#pragma once

#include "mcu.h"

// Look up a complete, contiguous span of immutable instruction bytes. The H8
// board decodes the low four page bits. A PC increment wraps within that page.
template <unsigned width> static inline const uint8_t *Navy_CodeROM(const mcu_t &mcu, uint8_t page, uint16_t offset)
{
    page &= 15;

    if (page == 0 && unsigned(offset) + width <= 0x8000)
        return &mcu.rom1[offset];

    if (page >= 1 && page <= 4 && unsigned(offset) + width <= 0x10000 && (mcu.rom2_mask & 0xffff) == 0xffff)
        return &mcu.rom2[(((unsigned(page) & 3) << 16) | offset) & mcu.rom2_mask];

    return nullptr;
}

static inline uint8_t Navy_ReadCodeAdvance(mcu_t &mcu)
{
    const uint8_t *rom = Navy_CodeROM<1>(mcu, mcu.cp, mcu.pc);
    const uint8_t value = rom ? *rom : MCU_Read(mcu, MCU_GetAddress(mcu.cp, mcu.pc));
    ++mcu.pc;

    return value;
}

template <bool read_word> static inline uint16_t Navy_OperandMemoryRead(mcu_t &mcu, uint8_t page, uint16_t offset)
{
    // The opcode handler raises address error before this rounded word access.
    // All direct ranges have even boundaries and contain both bytes of a word.
    if constexpr (read_word)
        offset &= 0xfffe;

    const unsigned physical_page = page & 15;
    const uint8_t *memory;

    if (physical_page == 0 && offset >= 0x8000 && offset < 0xe000)
        memory = &mcu.sram[offset & 0x7fff];
    else if (physical_page == 5 && mcu.is_mk1)
        memory = &mcu.sram[offset & 0x7fff];
    else if (physical_page == 0 && offset >= 0xfb80 && offset < 0xff80 && (mcu.dev_register[DEV_RAMCR] & 0x80))
        memory = &mcu.ram[offset - 0xfb80];
    else
    {
        constexpr unsigned width = read_word ? 2 : 1;
        memory = Navy_CodeROM<width>(mcu, page, offset);

        if (!memory)
        {
            const uint32_t address = MCU_GetAddress(page, offset);
            return read_word ? MCU_Read16(mcu, address) : MCU_Read(mcu, address);
        }
    }

    return read_word ? (unsigned(memory[0]) << 8) | memory[1] : memory[0];
}

void Navy_ClearROMInstructions();
void Navy_ExecuteROMInstruction(mcu_t &mcu);
