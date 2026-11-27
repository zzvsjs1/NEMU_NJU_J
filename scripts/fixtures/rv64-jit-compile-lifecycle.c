/*
 * Link this fixture against the normal statistics-enabled NEMU objects, omitting
 * nemu-main.o. Linker wrappers observe publication and inject failures during
 * load emission or at the arena boundary between native code and sidecars.
 */
#include "../../nemu/src/isa/riscv32/jit-rv64-internal.h"
#include <errno.h>
#include <time.h>

#ifdef CONFIG_DEVICE
#include <device/map.h>
#endif

#if !RV64_JIT_ENABLED || !RV64_JIT_STATS
#error "The compilation lifecycle fixture requires native RV64 JIT statistics"
#endif

void init_mem(void);

bool __real_rv64_jit_emit_load_instr(rv64_jit_writer_t *w, rv64_jit_reg_cache_t *regs, uint32_t instr, vaddr_t pc,
                                     uint32_t completed_count, rv64_jit_mmio_route_builder_t *mmio_routes);
bool __real_rv64_jit_finalise_mmio_routes(rv64_jit_writer_t *w, rv64_jit_mmio_route_builder_t *routes);
void __real_rv64_jit_perf_map_publish(const rv64_jit_block_t *block, const uint8_t *native_start, size_t native_size);

typedef enum
{
    EMIT_NORMALLY,
    REJECT_FIRST_LOAD,
    REJECT_SECOND_LOAD,
    EXHAUST_ONCE,
    EXHAUST_BOTH_ATTEMPTS,
    EXHAUST_MMIO_ROUTES,
    EXHAUST_JUMP_CACHE,
    EXHAUST_INDIRECT_PIC,
    EXHAUST_DIRECT_LINKS,
} injection_mode_t;

enum
{
    FIXTURE_LOAD_COUNT = 4,
    FIXTURE_ADDRESS_REG = 10,
    FIXTURE_RESULT_REG = 11,
};

static injection_mode_t injection_mode;
static uint32_t attempts;
static uint32_t emitted_loads;
static uint32_t injected_failures;
static uint64_t previous_publication;
static uint64_t initial_epoch;
static uint64_t initial_ifetch_generation;
static rv64_jit_emitted_site_stats_t complete_sites;
static const uint64_t load_value = UINT64_C(0x123456789abcdef0);
static size_t published_native_bytes;
#ifdef CONFIG_DEVICE
/* Reserve an aligned word just outside guest RAM for the direct-read fixture. */
static const paddr_t mmio_address = CONFIG_MBASE == 0 ? (paddr_t)CONFIG_MSIZE : (paddr_t)CONFIG_MBASE - sizeof(uint64_t);
static uint64_t mmio_word;
#endif

/* Observe the existing publication boundary without guessing sidecar padding. */
void __wrap_rv64_jit_perf_map_publish(const rv64_jit_block_t *block, const uint8_t *native_start, size_t native_size)
{
    published_native_bytes = native_size;
    __real_rv64_jit_perf_map_publish(block, native_start, native_size);
}

/* Earlier inactive finalisers consume no bytes, so the first live sidecar must fail in its real allocator. */
bool __wrap_rv64_jit_finalise_mmio_routes(rv64_jit_writer_t *w, rv64_jit_mmio_route_builder_t *routes)
{
    switch (injection_mode)
    {
    case EXHAUST_MMIO_ROUTES:
    case EXHAUST_JUMP_CACHE:
    case EXHAUST_INDIRECT_PIC:
    case EXHAUST_DIRECT_LINKS:
        break;
    default:
        return __real_rv64_jit_finalise_mmio_routes(w, routes);
    }

    assert((routes->state.site_count != 0) == (injection_mode == EXHAUST_MMIO_ROUTES));
    assert(w->indirect_jump_cache->state.used == (injection_mode == EXHAUST_JUMP_CACHE));
    assert(w->indirect_pic->state.used == (injection_mode == EXHAUST_INDIRECT_PIC));
    if (injection_mode != EXHAUST_MMIO_ROUTES)
    {
        assert((w->links->state.count != 0) == (injection_mode == EXHAUST_DIRECT_LINKS));
    }

    assert(!w->overflowed && w->cur < w->end);
    uint8_t *const saved_end = w->end;
    w->end = w->cur;
    injected_failures++;
    const bool routes_fit = __real_rv64_jit_finalise_mmio_routes(w, routes);
    assert(routes_fit == (injection_mode != EXHAUST_MMIO_ROUTES));

    if (!routes_fit)
    {
        /* Leave room for later sidecars so ignoring this failure cannot trigger a second, masking failure. */
        w->end = saved_end;
    }

    return routes_fit;
}

bool __wrap_rv64_jit_emit_load_instr(rv64_jit_writer_t *w, rv64_jit_reg_cache_t *regs, uint32_t instr, vaddr_t pc,
                                     uint32_t completed_count, rv64_jit_mmio_route_builder_t *mmio_routes)
{
    if (pc == RESET_VECTOR)
    {
        attempts++;
    }

    assert(__real_rv64_jit_emit_load_instr(w, regs, instr, pc, completed_count, mmio_routes));
    emitted_loads++;

    const bool reject = (injection_mode == REJECT_FIRST_LOAD && completed_count == 0) ||
                        (injection_mode == REJECT_SECOND_LOAD && completed_count == 1);
    const bool exhaust = completed_count == 1 &&
                         (injection_mode == EXHAUST_BOTH_ATTEMPTS || (injection_mode == EXHAUST_ONCE && injected_failures == 0));

    if (!reject && !exhaust)
    {
        return true;
    }

    injected_failures++;

    if (exhaust)
    {
        /* The overflow latch belongs to the attempt, beyond instruction rollback. */
        w->cur = w->end;
        w->overflowed = true;
    }

    return false;
}

static void begin_case(injection_mode_t mode)
{
    rv64_jit_arena_reset();
    init_isa();
    const paddr_t data_address = RESET_VECTOR + PAGE_SIZE;
    const uint32_t load = (FIXTURE_ADDRESS_REG << 15) | (RV64_FUNCT3_LD << 12) | (FIXTURE_RESULT_REG << 7) | RISCV_OPCODE_LOAD;

    /* Four LD a1,0(a0) instructions keep the real source and register paths simple. */
    for (uint32_t i = 0; i < FIXTURE_LOAD_COUNT; i++)
    {
        paddr_write(RESET_VECTOR + i * RISCV_BASE_INSN_BYTES, RISCV_BASE_INSN_BYTES, load);
    }

    paddr_write(data_address, sizeof(load_value), load_value);
    cpu.gpr[FIXTURE_ADDRESS_REG]._64 = data_address;
    cpu.gpr[FIXTURE_RESULT_REG]._64 = 0;
    injection_mode = mode;
    attempts = 0;
    emitted_loads = 0;
    injected_failures = 0;
    published_native_bytes = 0;
    initial_epoch = rv64_jit_native_cache_epoch;
    initial_ifetch_generation = rv64_jit_ifetch_generation;
    memset(&rv64_jit_stats, 0, sizeof(rv64_jit_stats));
}

static void check_unpublished_overflow(void)
{
    const rv64_jit_emitted_site_stats_t no_sites = {0};
    assert(attempts == 2 && injected_failures == 2);
    assert(rv64_jit_stats.arena_resets == 1 && rv64_jit_native_cache_epoch == initial_epoch + 1);
    assert(rv64_jit_stats.blocks_compiled == 0 && rv64_jit_stats.blocks_unsupported == 0 && published_native_bytes == 0);
    assert(memcmp(&rv64_jit_stats.emitted_sites, &no_sites, sizeof(no_sites)) == 0);
    assert(!rv64_jit_cache_slot(RESET_VECTOR)->valid && rv64_jit_code_used == 0);
    assert(!rv64_jit_write_may_touch_source_chunk(RESET_VECTOR, RISCV_BASE_INSN_BYTES));
}

static void check_sidecar_overflow(injection_mode_t mode)
{
    begin_case(mode);
    uint32_t insns = 1;

#ifdef CONFIG_DEVICE
    if (mode == EXHAUST_MMIO_ROUTES)
    {
        cpu.gpr[FIXTURE_ADDRESS_REG]._64 = mmio_address;
    }
#endif

    if (mode == EXHAUST_JUMP_CACHE || mode == EXHAUST_INDIRECT_PIC)
    {
        /* JALR x0,0(a0) selects the jump cache. JALR ra,0(a0) selects the call PIC. */
        const uint32_t rd = mode == EXHAUST_INDIRECT_PIC ? RISCV_GPR_LINK : RISCV_GPR_ZERO;
        const uint32_t jalr = (FIXTURE_ADDRESS_REG << 15) | (rd << 7) | RISCV_OPCODE_JALR;
        paddr_write(RESET_VECTOR + RISCV_BASE_INSN_BYTES, RISCV_BASE_INSN_BYTES, jalr);
        insns++;
    }

    assert(rv64_jit_compile_block(RESET_VECTOR, insns) == NULL);
    assert(emitted_loads == 2);
    check_unpublished_overflow();
}

/* A publication must be executable, own its source, and consume exactly its prefix. */
static void check_published(rv64_jit_block_t *block, uint32_t instructions)
{
    assert(block != NULL && block->valid && block->entry != NULL);
    assert(block->insn_count == instructions);
    assert(block->source_len == instructions * RISCV_BASE_INSN_BYTES);
    assert(block->source_segment_count == 1 && block->source_segments[0].len == block->source_len);
    assert(rv64_jit_stats.blocks_compiled == 1 && rv64_jit_stats.compiled_insns == instructions);
    assert(rv64_jit_stats.blocks_unsupported == 0);
    assert(rv64_jit_stats.emitted_sites.native_loads == instructions);
    assert(rv64_jit_write_may_touch_source_chunk(RESET_VECTOR, RISCV_BASE_INSN_BYTES));
    assert(rv64_jit_code_used != 0);

    /* Failed attempts and arena epochs must not consume publication identities. */
    assert(block->generation != 0);

    if (previous_publication != 0)
    {
        assert(block->generation == previous_publication + 1);
    }

    previous_publication = block->generation;
    rv64_jit_entry_budget = FIXTURE_LOAD_COUNT;
    rv64_jit_loop_extra = 0;
    rv64_jit_cpu_boundary_requested = false;
    assert(block->entry() == instructions);
    assert(cpu.gpr[FIXTURE_RESULT_REG]._64 == load_value);
    assert(cpu.pc == RESET_VECTOR + instructions * RISCV_BASE_INSN_BYTES);
    assert(rv64_jit_ifetch_generation == initial_ifetch_generation);
}

static word_t fixture_pte(paddr_t page, word_t flags)
{
    return ((word_t)(page >> PAGE_SHIFT) << RISCV_PTE_PPN_SHIFT) | flags;
}

/* Adjacent virtual instructions straddle a 2 MiB boundary. The second walk
 * uses a distinct level-zero table and maps a non-contiguous physical page. */
static void check_scanned_page_boundary(word_t next_leaf_flags, uint32_t next_instr, uint32_t expected_insns)
{
    begin_case(EMIT_NORMALLY);
    const paddr_t root = RESET_VECTOR + 8u * PAGE_SIZE;
    const paddr_t middle = root + PAGE_SIZE;
    const paddr_t first_leaf = middle + PAGE_SIZE;
    const paddr_t next_leaf = first_leaf + PAGE_SIZE;
    const paddr_t first_page = next_leaf + PAGE_SIZE;
    const paddr_t next_page = first_page + 3u * PAGE_SIZE;
    const vaddr_t next_pc = (RISCV64_SV39_VPN_MASK + 1u) * PAGE_SIZE;
    const vaddr_t start_pc = next_pc - RISCV_BASE_INSN_BYTES;
    const paddr_t first_word = first_page + PAGE_SIZE - RISCV_BASE_INSN_BYTES;
    const uint32_t pte_bytes = RISCV64_SV39_PTE_BYTES;
    paddr_write(root, pte_bytes, fixture_pte(middle, RISCV_PTE_V));
    paddr_write(middle, pte_bytes, fixture_pte(first_leaf, RISCV_PTE_V));
    paddr_write(middle + pte_bytes, pte_bytes, fixture_pte(next_leaf, RISCV_PTE_V));
    paddr_write(first_leaf + RISCV64_SV39_VPN_MASK * pte_bytes, pte_bytes, fixture_pte(first_page, RISCV_PTE_V | RISCV_PTE_X | RISCV_PTE_A));
    paddr_write(next_leaf, pte_bytes, fixture_pte(next_page, next_leaf_flags));
    paddr_write(first_word, RISCV_BASE_INSN_BYTES, UINT32_C(0x00150513)); /* ADDI a0,a0,1 */
    paddr_write(next_page, RISCV_BASE_INSN_BYTES, next_instr);

    cpu.prvi = RISCV64_PRIV_S;
    cpu.pc = start_pc;
    cpu.csr.satp = ((word_t)RISCV64_SATP_MODE_SV39 << RISCV64_SATP_MODE_SHIFT) | (root >> PAGE_SHIFT);
    cpu.gpr[FIXTURE_ADDRESS_REG]._64 = 0;
    uint8_t initial_cpu[sizeof(cpu)];
    memcpy(initial_cpu, &cpu, sizeof(cpu));
    rv64_jit_block_t *block = rv64_jit_compile_block(start_pc, 2);
    assert(memcmp(initial_cpu, &cpu, sizeof(cpu)) == 0);
    assert(block != NULL && block->translated && block->insn_count == expected_insns);
    assert(block->source_len == expected_insns * RISCV_BASE_INSN_BYTES && block->source_segment_count == expected_insns);
    assert(block->source_segments[0].paddr_start == first_word && block->source_segments[0].len == RISCV_BASE_INSN_BYTES);
    assert(block->ifetch_pt_page_count == 2u + expected_insns);
    assert(rv64_jit_write_may_touch_ifetch_page_table(first_leaf, pte_bytes));
    assert(rv64_jit_write_may_touch_ifetch_page_table(next_leaf, pte_bytes) == (expected_insns == 2));
    assert(rv64_jit_block_source_overlaps(block, next_page, RISCV_BASE_INSN_BYTES) == (expected_insns == 2));

    rv64_jit_entry_budget = 2;
    rv64_jit_loop_extra = 0;
    rv64_jit_cpu_boundary_requested = false;
    assert(block->entry() == expected_insns);
    assert(cpu.pc == start_pc + expected_insns * RISCV_BASE_INSN_BYTES);
    assert(cpu.gpr[FIXTURE_ADDRESS_REG]._64 == (expected_insns == 2 ? 3u : 1u));
}

/* The immediately preceding AUIPC defines the old base even if JALR overwrites it. */
static void check_auipc_jalr_link(void)
{
    begin_case(EMIT_NORMALLY);
    const uint32_t reg = FIXTURE_ADDRESS_REG;
    const uint32_t auipc = 0xfffff000u | (reg << 7) | RISCV_OPCODE_AUIPC;
    const uint32_t jalr = (13u << 20) | (reg << 15) | (reg << 7) | RISCV_OPCODE_JALR;
    const vaddr_t target = (vaddr_t)RESET_VECTOR - 4096u + 12u;
    paddr_write(RESET_VECTOR, 4, auipc);
    paddr_write(RESET_VECTOR + 4, 4, jalr);

    rv64_jit_block_t *block = rv64_jit_compile_block(RESET_VECTOR, 2);
    assert(block && block->insn_count == 2 && block->outgoing_link_count == 1);
    assert(block->outgoing_links[0].target_pc == target);
    rv64_jit_entry_budget = 2;
    rv64_jit_loop_extra = 0;
    rv64_jit_cpu_boundary_requested = false;
    assert(block->entry() == 2 && cpu.pc == target && cpu.gpr[reg]._64 == RESET_VECTOR + 8u);

    /* Compiling just the JALR must use the architectural register at entry. */
    rv64_jit_block_t *standalone = rv64_jit_compile_block(RESET_VECTOR + 4u, 1);
    assert(standalone && standalone->outgoing_link_count == 0);
    cpu.gpr[reg]._64 = RESET_VECTOR + 16u;
    rv64_jit_entry_budget = 1;
    rv64_jit_loop_extra = 0;
    assert(standalone->entry() == 1 && cpu.pc == RESET_VECTOR + 28u && cpu.gpr[reg]._64 == RESET_VECTOR + 8u);

    /* Clearing bit zero leaves bit one set. Retire only AUIPC and preserve the old rd for the trap. */
    begin_case(EMIT_NORMALLY);
    paddr_write(RESET_VECTOR, 4, (reg << 7) | RISCV_OPCODE_AUIPC);
    paddr_write(RESET_VECTOR + 4, 4, (3u << 20) | (reg << 15) | (reg << 7) | RISCV_OPCODE_JALR);
    block = rv64_jit_compile_block(RESET_VECTOR, 2);
    assert(block && block->insn_count == 2 && block->outgoing_link_count == 0);
    rv64_jit_loop_extra = 0;
    rv64_jit_entry_budget = 2;
    assert(block->entry() == 1 && cpu.pc == RESET_VECTOR + 4u && cpu.gpr[reg]._64 == RESET_VECTOR);

    /* AUIPC targeting x0 supplies no PC-relative base to the next instruction. */
    begin_case(EMIT_NORMALLY);
    paddr_write(RESET_VECTOR, 4, RISCV_OPCODE_AUIPC);
    paddr_write(RESET_VECTOR + 4, 4, (13u << 20) | (reg << 7) | RISCV_OPCODE_JALR);
    block = rv64_jit_compile_block(RESET_VECTOR, 2);
    assert(block && block->insn_count == 2 && block->outgoing_link_count == 0);
    rv64_jit_loop_extra = 0;
    rv64_jit_entry_budget = 2;
    assert(block->entry() == 2 && cpu.pc == 12u && cpu.gpr[reg]._64 == RESET_VECTOR + 8u);
}

/* A scan may publish the last complete word without speculatively reading beyond PMEM. */
static void check_last_ram_word(void)
{
    begin_case(EMIT_NORMALLY);
    const paddr_t last = ((paddr_t)CONFIG_MBASE + CONFIG_MSIZE - RISCV_BASE_INSN_BYTES) & ~(paddr_t)(RISCV_BASE_INSN_BYTES - 1u);
    paddr_write(last, RISCV_BASE_INSN_BYTES, UINT32_C(0x00150513)); /* ADDI a0,a0,1 */
    cpu.gpr[10]._64 = 0;
    rv64_jit_block_t *block = rv64_jit_compile_block(last, 2);
    assert(block && block->insn_count == 1 && block->source_segments[0].paddr_start == last);
    rv64_jit_loop_extra = 0;
    rv64_jit_entry_budget = 1;
    assert(block->entry() == 1 && cpu.pc == last + RISCV_BASE_INSN_BYTES && cpu.gpr[10]._64 == 1);
}

static uint64_t monotonic_ns(void)
{
    struct timespec now;
    assert(clock_gettime(CLOCK_MONOTONIC, &now) == 0);
    return (uint64_t)now.tv_sec * UINT64_C(1000000000) + (uint64_t)now.tv_nsec;
}

/* Measure the real compiler and whole-arena reset separately; execute no guest. */
static void benchmark_compilation(unsigned long iterations)
{
    begin_case(EMIT_NORMALLY);
    rv64_jit_block_t *warmup = rv64_jit_compile_block(RESET_VECTOR, FIXTURE_LOAD_COUNT);
    assert(warmup != NULL && warmup->valid && warmup->insn_count == FIXTURE_LOAD_COUNT);
    const size_t native_bytes = published_native_bytes;
    const size_t allocation_bytes = rv64_jit_code_used;
    rv64_jit_arena_reset();
    memset(&rv64_jit_stats, 0, sizeof(rv64_jit_stats));
    uint64_t compilation_ns = 0;
    uint64_t reset_ns = 0;

    for (unsigned long i = 0; i < iterations; i++)
    {
        const uint64_t compile_start = monotonic_ns();
        rv64_jit_block_t *block = rv64_jit_compile_block(RESET_VECTOR, FIXTURE_LOAD_COUNT);
        compilation_ns += monotonic_ns() - compile_start;
        assert(block != NULL && block->valid && block->insn_count == FIXTURE_LOAD_COUNT);
        assert(published_native_bytes == native_bytes && rv64_jit_code_used == allocation_bytes);
        const uint64_t reset_start = monotonic_ns();
        rv64_jit_arena_reset();
        reset_ns += monotonic_ns() - reset_start;
    }

    assert(rv64_jit_stats.blocks_compiled == iterations && rv64_jit_stats.arena_resets == iterations);
    printf("compile-benchmark iterations=%lu compilation_ns=%" PRIu64 " reset_ns=%" PRIu64
           " native_bytes=%zu allocation_bytes=%zu guest_executions=0\n",
           iterations, compilation_ns, reset_ns, native_bytes, allocation_bytes);
}

int main(int argc, char **argv)
{
    unsigned long benchmark_iterations = 0;

    if (argc == 3 && strcmp(argv[1], "--benchmark") == 0)
    {
        char *end = NULL;
        errno = 0;
        benchmark_iterations = strtoul(argv[2], &end, 10);
        assert(errno == 0 && end != argv[2] && *end == '\0' && benchmark_iterations > 0);
        assert(benchmark_iterations < UINT32_MAX / FIXTURE_LOAD_COUNT);
    }
    else
    {
        assert(argc == 1);
    }

    init_mem();
    init_isa();

#ifdef CONFIG_DEVICE
    if (benchmark_iterations == 0)
    {
        add_mmio_map_with_direct_read("fixture", mmio_address, &mmio_word, sizeof(mmio_word), NULL, IO_MAP_DIRECT_READ_8);
    }

    mmio_freeze_direct_routes();
#endif

    assert(rv64_jit_code_init());

    if (benchmark_iterations != 0)
    {
        benchmark_compilation(benchmark_iterations);
        return 0;
    }

    begin_case(EMIT_NORMALLY);
    check_published(rv64_jit_compile_block(RESET_VECTOR, FIXTURE_LOAD_COUNT), FIXTURE_LOAD_COUNT);
    complete_sites = rv64_jit_stats.emitted_sites;
    assert(attempts == 1 && emitted_loads == 4 && injected_failures == 0);
    assert(rv64_jit_stats.arena_resets == 0 && rv64_jit_native_cache_epoch == initial_epoch);

    begin_case(REJECT_FIRST_LOAD);
    assert(rv64_jit_compile_block(RESET_VECTOR, FIXTURE_LOAD_COUNT) == NULL);
    rv64_jit_block_t *negative = rv64_jit_cache_slot(RESET_VECTOR);
    const rv64_jit_emitted_site_stats_t no_sites = {0};
    assert(attempts == 1 && emitted_loads == 1 && injected_failures == 1);
    assert(negative->valid && negative->entry == NULL && negative->generation == 0);
    assert(negative->source_len == RISCV_BASE_INSN_BYTES);
    assert(rv64_jit_stats.blocks_compiled == 0 && rv64_jit_stats.blocks_unsupported == 1);
    assert(memcmp(&rv64_jit_stats.emitted_sites, &no_sites, sizeof(no_sites)) == 0);
    assert(rv64_jit_write_may_touch_source_chunk(RESET_VECTOR, RISCV_BASE_INSN_BYTES));

    /* A rewritten unsupported instruction must lose its negative cache marker. */
    paddr_write(RESET_VECTOR, RISCV_BASE_INSN_BYTES, UINT32_C(0x00000013)); /* ADDI x0,x0,0 */
    assert(!negative->valid);
    assert(!rv64_jit_write_may_touch_source_chunk(RESET_VECTOR, RISCV_BASE_INSN_BYTES));
    assert(rv64_jit_stats.invalidated_blocks == 1);
    assert(rv64_jit_native_cache_epoch == initial_epoch + 1);

    begin_case(REJECT_SECOND_LOAD);
    check_published(rv64_jit_compile_block(RESET_VECTOR, FIXTURE_LOAD_COUNT), 1);
    assert(attempts == 1 && emitted_loads == 2 && injected_failures == 1);
    assert(rv64_jit_stats.arena_resets == 0 && rv64_jit_native_cache_epoch == initial_epoch);

    begin_case(EXHAUST_ONCE);
    check_published(rv64_jit_compile_block(RESET_VECTOR, FIXTURE_LOAD_COUNT), FIXTURE_LOAD_COUNT);
    assert(attempts == 2 && emitted_loads == 6 && injected_failures == 1);
    assert(rv64_jit_stats.arena_resets == 1 && rv64_jit_native_cache_epoch == initial_epoch + 1);
    assert(rv64_jit_stats.unsupported_by_opcode[RISCV_OPCODE_LOAD] == 0);
    assert(memcmp(&rv64_jit_stats.emitted_sites, &complete_sites, sizeof(complete_sites)) == 0);

    begin_case(EXHAUST_BOTH_ATTEMPTS);
    assert(rv64_jit_compile_block(RESET_VECTOR, FIXTURE_LOAD_COUNT) == NULL);
    assert(emitted_loads == 4);
    assert(rv64_jit_stats.unsupported_by_opcode[RISCV_OPCODE_LOAD] == 0);
    check_unpublished_overflow();

#ifdef CONFIG_DEVICE
    check_sidecar_overflow(EXHAUST_MMIO_ROUTES);
#endif
    check_sidecar_overflow(EXHAUST_JUMP_CACHE);
    check_sidecar_overflow(EXHAUST_INDIRECT_PIC);
    check_sidecar_overflow(EXHAUST_DIRECT_LINKS);

    /* A later attempt is still eligible, and gets the next publication identity. */
    begin_case(EMIT_NORMALLY);
    check_published(rv64_jit_compile_block(RESET_VECTOR, FIXTURE_LOAD_COUNT), FIXTURE_LOAD_COUNT);

    const word_t fetchable = RISCV_PTE_V | RISCV_PTE_X | RISCV_PTE_A;
    const uint32_t add_two = UINT32_C(0x00250513); /* ADDI a0,a0,2 */
    check_scanned_page_boundary(fetchable, add_two, 2);
    check_scanned_page_boundary(fetchable, 0, 1); /* Emission rejects the new source segment. */
    check_scanned_page_boundary(fetchable & ~RISCV_PTE_A, add_two, 1); /* Lookahead must not raise an instruction page fault. */
    check_auipc_jalr_link();
    check_last_ram_word();
    puts("RV64 JIT compilation lifecycle: normal, negative invalidation, prefix, one retry, emitter and sidecar overflow, recovery and Sv39 scan boundaries passed");
    return 0;
}
