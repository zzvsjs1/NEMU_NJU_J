#include "atomics.h"

static volatile uintptr_t fault_count, fault_cause, fault_addr;

void handle_fault(Event event, Context *context)
{
    check(event.event == EVENT_ERROR);
    fault_count++;
    fault_cause = context->mcause;
    asm volatile("csrr %0, mtval" : "=r"(fault_addr));
    context->mepc += 4;
}

uintptr_t load_reserved(volatile unsigned *ptr)
{
    uintptr_t result;
    asm volatile("lr.w.aq %0, (%1)" : "=r"(result) : "r"(ptr) : "memory");
    return result;
}

bool store_conditional(volatile unsigned *ptr, unsigned value)
{
    uintptr_t status;
    asm volatile("sc.w.rl %0, %2, (%1)" : "=r"(status) : "r"(ptr), "r"(value) : "memory");
    return status == 0;
}

// Check the returned value and the byte width of each update independently.
// On RV64 the upper bits of a .W source must be ignored and the old value
// sign-extended even for the two unsigned comparisons.
#define CHECK_AMO(opcode, type, initial, source, result) \
    do \
    { \
        volatile type location = (initial); \
        uintptr_t old; \
        asm volatile(opcode " %0, %2, (%1)" : "=r"(old) : "r"(&location), "r"((uintptr_t)(source)) : "memory"); \
        check(old == (uintptr_t)(initial)); \
        check(location == (type)(result)); \
    } while (0)

#define CHECK_WIDTH(suffix, type, minimum) \
    do \
    { \
        CHECK_AMO("amoswap" suffix ".aqrl", type, -3, 9, 9); \
        CHECK_AMO("amoadd" suffix, type, -1, 1, 0); \
        CHECK_AMO("amoxor" suffix ".aq", type, 0x7a, 0x6b, 0x11); \
        CHECK_AMO("amoand" suffix ".rl", type, 0x76, 0x3a, 0x32); \
        CHECK_AMO("amoor" suffix, type, 0x76, 0x3a, 0x7e); \
        CHECK_AMO("amomin" suffix, type, minimum, 1, minimum); \
        CHECK_AMO("amomin" suffix, type, 1, -1, -1); \
        CHECK_AMO("amomax" suffix, type, minimum, 0, 0); \
        CHECK_AMO("amomax" suffix, type, 1, -1, 1); \
        CHECK_AMO("amominu" suffix, type, -1, 1, 1); \
        CHECK_AMO("amominu" suffix, type, 1, -1, 1); \
        CHECK_AMO("amomaxu" suffix, type, -1, 1, -1); \
        CHECK_AMO("amomaxu" suffix, type, 1, minimum, minimum); \
    } while (0)

static void check_widths(void)
{
    CHECK_WIDTH(".w", uint32_t, INT32_MIN);
    volatile unsigned value = UINT32_MAX;
    check(load_reserved(&value) == UINTPTR_MAX);
    asm volatile("amoadd.w zero, %1, (%0)" : : "r"(&value), "r"(2) : "memory");
    check(value == 1 && !store_conditional(&value, 42));

    // Aliases are legal. Both sources are captured before rd changes.
    uintptr_t reg = (uintptr_t)&value;
    asm volatile("amoswap.w %0, %1, (%0)" : "+r"(reg) : "r"(19) : "memory");
    check(reg == 1 && value == 19);
    reg = 3;
    asm volatile("amoadd.w %0, %0, (%1)" : "+r"(reg) : "r"(&value) : "memory");
    check(reg == 19 && value == 22);

    load_reserved(&value);
    asm volatile("sfence.vma" : : : "memory");
    check(!store_conditional(&value, 42));
    load_reserved(&value);
    asm volatile("csrw satp, zero" : : : "memory");
    check(!store_conditional(&value, 42) && value == 22);

    // Both ordering bits are legal on either half. The second SC lacks a
    // reservation and must still return failure without changing memory.
    uintptr_t old, status;
    asm volatile("lr.w.aqrl %0, (%2)\nsc.w.aqrl %1, %3, (%2)" : "=&r"(old), "=r"(status) : "r"(&value), "r"(UINT32_MAX) : "memory");
    check(old == 22 && !status && value == UINT32_MAX);
    asm volatile("sc.w.aqrl %0, zero, (%1)" : "=r"(status) : "r"(&value) : "memory");
    check(status == 1 && value == UINT32_MAX);

    // Discarding both register results still reserves and writes the word.
    asm volatile("lr.w zero, (%0)\nsc.w zero, %1, (%0)" : : "r"(&value), "r"(33) : "memory");
    check(value == 33);

#if __riscv_xlen == 64
    CHECK_WIDTH(".d", uint64_t, INT64_MIN);
    volatile uint64_t wide = UINT64_C(0x7654321080000000);
    asm volatile("amomaxu.w %0, %2, (%1)" : "=r"(old) : "r"(&wide), "r"(UINT64_C(0xdeadbeef00000001)) : "memory");
    check(old == (uintptr_t)INT32_MIN && wide == UINT64_C(0x7654321080000000));
    asm volatile("lr.d.aq %0, (%2)\nsc.d.rl %1, %3, (%2)" : "=&r"(old), "=r"(status) : "r"(&wide), "r"(UINT64_C(0x1020304050607080)) : "memory");
    check(old == UINT64_C(0x7654321080000000) && !status && wide == UINT64_C(0x1020304050607080));
    asm volatile("lr.d zero, (%1)\nsc.w %0, zero, (%1)" : "=r"(status) : "r"(&wide) : "memory");
    check(status != 0 && wide == UINT64_C(0x1020304050607080));
    asm volatile("lr.d.aqrl %0, (%2)\nsc.d.aqrl %1, %3, (%2)" : "=&r"(old), "=r"(status) : "r"(&wide), "r"(UINT64_MAX) : "memory");
    check(old == UINT64_C(0x1020304050607080) && !status && wide == UINT64_MAX);
    putstr("ATOMIC DOUBLEWORD OK\n");
#endif
    putstr("ATOMIC AMO OK\n");
}

#ifdef __riscv_e
/**
 * @brief The assembler rejects high registers under ilp32e. Execute one encoded
 * instruction followed by ret, with a0 holding the address and a1 the source.
 * An illegal operation must leave a0 and both halves of the target intact.
 */
static void check_illegal_amo(uint32_t instruction)
{
    static uint32_t code[] = {0, 0x00008067u};
    uintptr_t (*run)(volatile uint32_t *, uint32_t) = (void *)code;
    volatile uint32_t target[2] __attribute__((aligned(8))) = {7, 11};
    const uintptr_t before = fault_count;

    code[0] = instruction;
    asm volatile(".word 0x0000100f" : : : "memory"); // fence.i
    const uintptr_t result = run(target, 3);
    check(fault_count == before + 1 && fault_cause == 2);
    check(result == (uintptr_t)target && target[0] == 7 && target[1] == 11);
}

/** @brief Check the highest legal RV32E register and reject encodings outside the reduced register file. */
static void check_rv32e_operands(void)
{
    // x15 is legal in all three positions, including when they alias.
    volatile uint32_t value = 7;
    register uintptr_t operand asm("a5") = (uintptr_t)&value;
    asm volatile("amoadd.w %0, %0, (%0)" : "+r"(operand) : : "memory");
    check(operand == 7 && value == 7 + (uintptr_t)&value);

    const uint32_t rd = 10u << 7, rs1 = 10u << 15, rs2 = 11u << 20;
    const uint32_t amoadd_w = 0x0000202fu;
    for (unsigned reg = 16; reg < 32; ++reg)
    {
        check_illegal_amo(amoadd_w | (reg << 7) | rs1 | rs2);
        check_illegal_amo(amoadd_w | rd | (reg << 15) | rs2);
        check_illegal_amo(amoadd_w | rd | rs1 | (reg << 20));
    }

    check_illegal_amo(0x1000302fu | rd | rs1);       // LR.D
    check_illegal_amo(0x1800302fu | rd | rs1 | rs2); // SC.D
    check_illegal_amo(0x0000302fu | rd | rs1 | rs2); // AMOADD.D
    putstr("ATOMIC RV32E OK\n");
}
#endif

// Set MPRV only for the instruction under test. An error must leave rd and
// the target untouched. Returning to M-mode restores normal data access.
#define PROBE(instruction, address, cause, status_bits) \
    do \
    { \
        const uintptr_t addr = (uintptr_t)(address); \
        const uintptr_t before = fault_count; \
        uintptr_t result = 0x1234, saved; \
        asm volatile("csrrw %1, mstatus, %3\n" instruction "\ncsrw mstatus, %1" \
                     : "+r"(result), "=&r"(saved) \
                     : "r"(addr), "r"((uintptr_t)(status_bits)) \
                     : "memory"); \
        check(fault_count == before + 1 && fault_cause == (cause)); \
        check((cause) == 2 || fault_addr == addr); \
        check(result == 0x1234); \
    } while (0)

#if __riscv_xlen == 32
/**
 * @brief Access the same leaf under the same effective privilege as the following
 * atomic probe. A distinct store value proves that the alias was writable.
 */
static void check_scalar_alias(uintptr_t alias, volatile uint32_t *physical, uintptr_t mprv)
{
    const uintptr_t before = fault_count;
    const uint32_t initial = *physical;
    const uint32_t replacement = initial ^ 1u;
    uintptr_t observed, saved;
    asm volatile("csrrw %1, mstatus, %3\n"
                 "lw %0, 0(%2)\n"
                 "sw %4, 0(%2)\n"
                 "csrw mstatus, %1"
                 : "=&r"(observed), "=&r"(saved)
                 : "r"(alias), "r"(mprv), "r"(replacement)
                 : "memory");
    check(fault_count == before && observed == initial && *physical == replacement);
    *physical = initial;
}
#endif

static void check_faults(void)
{
    static uint32_t page[1024] __attribute__((aligned(4096)));
    page[0] = 0xabc;
    PROBE("lr.w %0, (%2)", (uintptr_t)page + 1, 4, 0);
    PROBE("sc.w %0, zero, (%2)", (uintptr_t)page + 2, 6, 0);
    PROBE("amoadd.w %0, %0, (%2)", (uintptr_t)page + 2, 6, 0);
    PROBE("lr.w %0, (%2)", 0xa0000300, 5, 0);
    PROBE("sc.w %0, zero, (%2)", 0xa0000300, 7, 0);
    PROBE("amoswap.w %0, zero, (%2)", 0xa0000300, 7, 0);
    PROBE(".word 0x1010202f", 0, 2, 0); // LR with non-zero rs2.
    PROBE(".word 0xf800202f", 0, 2, 0); // Reserved funct5.
    PROBE(".word 0x0000002f", 0, 2, 0); // Byte operation outside A.
#if __riscv_xlen == 64
    PROBE("lr.d %0, (%2)", page + 1, 4, 0);
    PROBE("sc.d %0, zero, (%2)", page + 1, 6, 0);
    PROBE("amoswap.d %0, zero, (%2)", page + 1, 6, 0);
    PROBE("amoadd.w %0, zero, (%2)", UINT64_C(0x180000000), 7, 0);
#else
    PROBE(".word 0x0000302f", 0, 2, 0); // Doubleword operation on RV32.
#endif

    // Map one user page read-only. A failed SC must still perform address
    // translation and fault on permissions, even without an outstanding LR.
    AddrSpace as;
    prepare_address_space(&as);
    const uintptr_t user_va = (uintptr_t)as.area.start;
    const uintptr_t writable_alias = user_va + 8192;
    const uintptr_t mprv = 1u << 17;
    map(&as, as.area.start, page, MMAP_READ);
    map(&as, (void *)writable_alias, page, MMAP_READ | MMAP_WRITE);
    const uintptr_t mode = (uintptr_t)1 << (__riscv_xlen - 1);
    asm volatile("csrw satp, %0\nsfence.vma" : : "r"(mode | ((uintptr_t)as.ptr >> 12)) : "memory");

    uintptr_t old, saved;
    asm volatile("csrrw %1, mstatus, %3\nlr.w %0, (%2)\ncsrw mstatus, %1" : "=&r"(old), "=&r"(saved) : "r"(user_va), "r"(mprv) : "memory");
    check(old == 0xabc);
    PROBE("sc.w %0, zero, (%2)", user_va, 15, mprv);
    PROBE("sc.w %0, zero, (%2)", user_va, 15, mprv);
    PROBE("amoswap.w %0, zero, (%2)", user_va, 15, mprv);
    PROBE("lr.w %0, (%2)", user_va + 4096, 13, mprv);
    PROBE("amoadd.w %0, zero, (%2)", user_va + 4096, 15, mprv);
#if __riscv_xlen == 64
    PROBE("lr.d %0, (%2)", user_va | (UINT64_C(1) << 39), 13, mprv);
    PROBE("sc.d %0, zero, (%2)", user_va, 15, mprv);
    PROBE("amoor.d %0, zero, (%2)", user_va, 15, mprv);
#endif

    // NEMU tracks physical reservations, so the writable alias can complete
    // a pair started through the read-only mapping. A same-value store
    // through that alias must then make the otherwise identical SC fail.
    uintptr_t status;
    asm volatile("csrrw %1, mstatus, %4\n"
                 "lr.w %0, (%2)\n"
                 "sc.w %0, %0, (%3)\n"
                 "csrw mstatus, %1"
                 : "=&r"(status), "=&r"(saved)
                 : "r"(user_va), "r"(writable_alias), "r"(mprv)
                 : "memory");
    check(status == 0);
    asm volatile("csrrw %1, mstatus, %4\n"
                 "lr.w %0, (%2)\n"
                 "sw %0, 0(%3)\n"
                 "sc.w %0, zero, (%3)\n"
                 "csrw mstatus, %1"
                 : "=&r"(status), "=&r"(saved)
                 : "r"(user_va), "r"(writable_alias), "r"(mprv)
                 : "memory");
    check(status == 1);

    const unsigned root_shift = __riscv_xlen == 64 ? 30 : 22;
    volatile uintptr_t *root = as.ptr;
#if __riscv_xlen == 32
    // Preserve the legacy scalar Sv32 subset while enforcing U/A/D on A
    // extension accesses. The high PPN bit must never alias the low page.
    const uintptr_t user = 1u << 4;
    const uintptr_t accessed = 1u << 6;
    const uintptr_t dirty = 1u << 7;
    const uintptr_t physical_bit_32 = 1u << 30;
    volatile uintptr_t *table = (uintptr_t *)((root[user_va >> root_shift] >> 10) << 12);
    volatile uintptr_t *leaf = &table[(writable_alias >> 12) & 0x3ff];
    const uintptr_t mapped = *leaf;

    *leaf = mapped & ~accessed;
    asm volatile("sfence.vma" : : : "memory");
    check_scalar_alias(writable_alias, page, mprv);
    PROBE("lr.w %0, (%2)", writable_alias, 13, mprv);

    *leaf = mapped & ~dirty;
    asm volatile("sfence.vma" : : : "memory");
    check_scalar_alias(writable_alias, page, mprv);
    PROBE("sc.w %0, zero, (%2)", writable_alias, 15, mprv);
    PROBE("amoadd.w %0, zero, (%2)", writable_alias, 15, mprv);

    *leaf = mapped & ~user;
    asm volatile("sfence.vma" : : : "memory");
    check_scalar_alias(writable_alias, page, mprv);
    PROBE("lr.w %0, (%2)", writable_alias, 13, mprv);

    *leaf = mapped | physical_bit_32;
    asm volatile("sfence.vma" : : : "memory");
    PROBE("lw %0, 0(%2)", writable_alias, 5, mprv);
    PROBE("sw %0, 0(%2)", writable_alias, 7, mprv);
    PROBE("lr.w %0, (%2)", writable_alias, 5, mprv);
    PROBE("amoadd.w %0, zero, (%2)", writable_alias, 7, mprv);

    // The same width check must precede each page-table dereference.
    *leaf = mapped;
    root[user_va >> root_shift] |= physical_bit_32;
    asm volatile("sfence.vma" : : : "memory");
    PROBE("lw %0, 0(%2)", writable_alias, 5, mprv);
    PROBE("sw %0, 0(%2)", writable_alias, 7, mprv);
#endif

    // A valid non-leaf pointer outside installed RAM is an access fault
    // during translation. It must never trigger the MMIO register handlers.
    root[user_va >> root_shift] = (0xa0000000u >> 2) | 1u;
    asm volatile("sfence.vma" : : : "memory");
    PROBE("lw %0, 0(%2)", user_va, 5, mprv);
    PROBE("sw %0, 0(%2)", user_va, 7, mprv);
    PROBE("lr.w %0, (%2)", user_va, 5, mprv);
    PROBE("sc.w %0, zero, (%2)", user_va, 7, mprv);
    PROBE("amoadd.w %0, zero, (%2)", user_va, 7, mprv);
    asm volatile("csrw satp, zero\nsfence.vma" : : : "memory");
    check(page[0] == 0xabc);
    putstr("ATOMIC FAULTS OK\n");
}

/** @brief Verify that an atomic instruction update invalidates previously translated code. */
static void check_code_write(void)
{
    static uint32_t code[] = {0x00100513u, 0x00008067u}; // li a0, 1 and ret.
    int (*run)(void) = (int (*)(void))code;
    for (int i = 0; i < 16; i++)
        check(run() == 1);

    asm volatile("amoswap.w zero, %1, (%0)\n.word 0x0000100f" : : "r"(code), "r"(0x00200513u) : "memory");
    check(run() == 2);
    putstr("ATOMIC CODE OK\n");
}

/** @brief Verify the advertised A extension and exercise atomic operations on the configured guest. */
void check_instructions(void)
{
    uintptr_t misa;
    asm volatile("csrr %0, misa" : "=r"(misa));
    // Bit zero advertises A on every target, including the reduced RV32E profile.
    check(misa & 1);
    check_widths();
#ifdef __riscv_e
    check((misa & (1u << ('E' - 'A'))) && !(misa & (1u << ('I' - 'A'))));
    check_rv32e_operands();
#endif
    check_reservations();
    check_faults();
    check_code_write();
}
