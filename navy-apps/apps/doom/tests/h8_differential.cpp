#include "navy_h8.h"
#include "diagnostics.h"
#include "generated/mcu_timer.h"
#include "pcm.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <tuple>
#include <utility>

// Keep a second set of original opcode handlers and tables. Both interpreters
// use the same hardware bus on separate MCU instances.
namespace reference
{
extern decltype(::MCU_Operand_Table) MCU_Operand_Table;
extern decltype(::MCU_Opcode_Table) MCU_Opcode_Table;
#include "mcu_opcodes.cpp"

void execute(mcu_t &mcu)
{
    const uint8_t operand = MCU_ReadCodeAdvance(mcu);
    MCU_Operand_Table[operand](mcu, operand);

    if (mcu.sr & STATUS_T)
        MCU_Interrupt_Exception(mcu, EXCEPTION_SOURCE_TRACE);
}
} // namespace reference

void MCU_ReadInstruction(mcu_t &mcu);

struct Machine
{
    mcu_t mcu{};
    mcu_timer_t timer{};
    pcm_t pcm{};

    Machine()
    {
        mcu.timer = &timer;
        timer.mcu = &mcu;
        mcu.pcm = &pcm;
        pcm.mcu = &mcu;

        mcu.is_mk1 = true;
        mcu.rom2_mask = 0x3ffff;

        for (unsigned i = 0; i < sizeof(mcu.sram); ++i)
            mcu.sram[i] = (i * 7) ^ (i >> 3);

        for (unsigned i = 0; i < sizeof(mcu.ram); ++i)
            mcu.ram[i] = 255 - i;

        for (unsigned i = 0; i < sizeof(mcu.rom1); ++i)
            mcu.rom1[i] = i * 3;

        for (unsigned i = 0; i < sizeof(mcu.rom2); ++i)
            mcu.rom2[i] = i * 5;
    }
};

static Machine candidate, stock;
static unsigned instruction_count;

static void check(bool equal, const char *what)
{
    if (!equal)
    {
        std::fprintf(stderr, "H8 comparison %u: %s\n", instruction_count, what);
        std::exit(1);
    }
}

static auto state(const mcu_t &mcu)
{
    return std::tie(mcu.cp, mcu.pc, mcu.sr, mcu.exception_pending, mcu.operand_type, mcu.operand_ep, mcu.operand_ea, mcu.operand_size,
                    mcu.operand_data, mcu.operand_reg, mcu.opcode_extended, mcu.operand_status, mcu.br, mcu.dp, mcu.ep, mcu.tp);
}

struct InstructionAddress
{
    uint8_t page;
    uint16_t offset;
};

static uint8_t &instruction_byte(mcu_t &mcu, uint8_t page, uint16_t pc)
{
    page &= 15;

    if (page == 0)
        return pc < 0x8000 ? mcu.rom1[pc] : mcu.sram[pc & 0x7fff];

    if (page == 5)
        return mcu.sram[pc & 0x7fff];

    const unsigned bank = (page & 3) + ((page & 8) ? 4 : 0);
    return mcu.rom2[(bank * 65536 + pc) & mcu.rom2_mask];
}

static void emit_instruction(mcu_t &mcu, InstructionAddress start, unsigned prefix, bool extended)
{
    const unsigned high_nibble = prefix >> 4;
    const unsigned reg = prefix & 7;

    auto emit_byte = [&](uint8_t value) { instruction_byte(mcu, start.page, start.offset++) = value; };

    emit_byte(prefix);

    if ((high_nibble == 0 && reg == 4 && (prefix & 8)) || (high_nibble == 1 && reg == 5) || high_nibble == 15)
    {
        emit_byte(0);
        emit_byte(19);
    }
    else if ((high_nibble == 0 && (reg == 4 || reg == 5)) || high_nibble == 14 || high_nibble == 2)
    {
        emit_byte(0xfb);
    }
    else if (high_nibble == 3)
    {
        emit_byte(0xff);
        emit_byte(0x90);
    }

    if (extended)
        emit_byte(0);

    emit_byte(0x70 | reg); // CMP exercises actual byte/word fetching and address-error traps.
}

static void run_instruction(InstructionAddress start, unsigned variant)
{
    for (auto *mcu : {&candidate.mcu, &stock.mcu})
    {
        mcu->pc = start.offset;
        mcu->cp = start.page;
        mcu->sr = (variant * 3) | ((variant & 1) ? STATUS_T : 0);
        mcu->dp = variant % 3 == 0 ? 0 : 5;
        mcu->ep = variant % 3 == 1 ? 0 : 5;
        mcu->tp = variant % 3 == 2 ? 0 : 5;
        mcu->br = (variant & 1) ? 0x80 : 0xfb;
        mcu->exception_pending = static_cast<MCU_Exception_Source>(-1);

        const unsigned base = (variant & 2) ? 0x8320 : 0xfc00;
        for (unsigned reg = 0; reg < 8; ++reg)
            mcu->r[reg] = base + variant + reg;
    }

    MCU_ReadInstruction(candidate.mcu);
    reference::execute(stock.mcu);

    check(state(candidate.mcu) == state(stock.mcu), "instruction, flags, exception or operand decode differs");
    check(!std::memcmp(candidate.mcu.r, stock.mcu.r, sizeof(stock.mcu.r)), "general register differs");

    ++instruction_count;
}

static void exercise_instructions()
{
    // Includes ROM/SRAM boundaries, PC wrapping, upper page aliases and mutable SRAM code.
    constexpr InstructionAddress starts[] = {{0, 0x1100}, {0, 0x7ffd}, {0x31, 0xfffd}, {4, 0x3210}, {5, 0x8100}, {0xf9, 0x1900}};

    for (const auto start : starts)
    {
        for (unsigned prefix = 0; prefix < 256; ++prefix)
        {
            const auto handler = reference::MCU_Operand_Table[prefix];
            if (handler != reference::MCU_Operand_General && handler != reference::MCU_Jump_Bcc)
                continue;

            for (bool extended : {false, true})
            {
                // Every iteration reuses the same physical ROM addresses for different opcodes.
                for (auto *mcu : {&candidate.mcu, &stock.mcu})
                {
                    emit_instruction(*mcu, start, prefix, extended);
                    MCU_Reset(*mcu);
                }

                for (unsigned variant = 0; variant < 12; ++variant)
                    run_instruction(start, variant);
            }
        }
    }
}

static void exercise_cache_lifetime()
{
    // BRA and BRN have opposite results at the same aliased guest PC. Switch
    // live MCU instances and then replace code at an unchanged host address.
    auto check_branch = [](mcu_t &mcu, uint8_t page, bool taken)
    {
        mcu.cp = page;
        mcu.pc = 0x2100;

        MCU_ReadInstruction(mcu);
        check(mcu.pc == (taken ? 0x20fd : 0x2102), "shared, stale or mutable instruction cache entry");
    };

    const InstructionAddress rom{1, 0x2100};
    const InstructionAddress ram{5, 0x2100};

    emit_instruction(candidate.mcu, rom, 0x20, false);
    emit_instruction(stock.mcu, rom, 0x21, false);
    MCU_Reset(candidate.mcu);
    MCU_Reset(stock.mcu);

    check_branch(candidate.mcu, rom.page, true);
    check_branch(stock.mcu, rom.page, false);
    check_branch(candidate.mcu, rom.page, true);

    emit_instruction(candidate.mcu, rom, 0x21, false);
    MCU_Reset(candidate.mcu);
    check_branch(candidate.mcu, rom.page, false);

    emit_instruction(candidate.mcu, rom, 0x20, false);
    MCU_PatchROM(candidate.mcu);
    check_branch(candidate.mcu, rom.page, true);

    emit_instruction(candidate.mcu, ram, 0x20, false);
    check_branch(candidate.mcu, ram.page, true);

    emit_instruction(candidate.mcu, ram, 0x21, false);
    check_branch(candidate.mcu, ram.page, false);
}

static void exercise_bus()
{
    constexpr unsigned offsets[] = {0,      1,      0x7ffe, 0x7fff, 0x8000, 0x8001, 0xdffe, 0xdfff, 0xe03d,
                                    0xe03e, 0xe03f, 0xf106, 0xfb7f, 0xfb80, 0xfb81, 0xff7e, 0xff7f, 0xffff};

    auto &actual = candidate.mcu;
    auto &expected = stock.mcu;

    for (unsigned ram_enabled : {0, 128})
    {
        for (unsigned page : {0, 1, 3, 4, 5, 8, 15, 0x30, 0x35})
        {
            for (unsigned offset : offsets)
            {
                for (auto *mcu : {&actual, &expected})
                {
                    mcu->dev_register[DEV_RAMCR] = ram_enabled;
                    mcu->ga_int_trigger = 3;
                    mcu->pcm->irq_assert = true;
                    mcu->pcm->irq_channel = 7;

                    MCU_Interrupt_SetRequest(*mcu, INTERRUPT_SOURCE_IRQ0, 1);
                    MCU_Interrupt_SetRequest(*mcu, INTERRUPT_SOURCE_IRQ1, 1);
                }

                const auto address = MCU_GetAddress(page, offset);
                check(Navy_OperandMemoryRead<false>(actual, page, offset) == MCU_Read(expected, address), "byte operand differs");
                check(Navy_OperandMemoryRead<true>(actual, page, offset) == MCU_Read16(expected, address), "word operand differs");

                actual.cp = expected.cp = page;
                actual.pc = expected.pc = offset;

                check(Navy_ReadCodeAdvance(actual) == MCU_ReadCodeAdvance(expected) && actual.pc == expected.pc, "code fetch differs");
                check(actual.ga_int_trigger == expected.ga_int_trigger && actual.pcm->irq_assert == expected.pcm->irq_assert &&
                          actual.interrupt_pending.begin() == expected.interrupt_pending.begin(),
                      "MMIO acknowledge side effects differ");
            }
        }
    }
}

int main()
{
    Diag_SetCallback(nullptr);

    exercise_instructions();
    exercise_cache_lifetime();
    exercise_bus();

    std::printf("H8: %u instruction comparisons and bus boundary checks passed\n", instruction_count);
}
